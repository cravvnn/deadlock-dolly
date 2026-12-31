#include "dolly_dxr_sun_dx11.hpp"
#include "dolly_dxr_sun_dxil_generated.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dolly::dxr_sun_dx11::detail {

using Microsoft::WRL::ComPtr;

namespace {

constexpr std::uint32_t kFrameRing = 2;
constexpr std::size_t kCbAlignedBytes = 256;

struct SunRayCbCpu {
    float inv_view_proj[16];
    float sun_dir_dist[4];
    float sun_tangent_sin[4];
    float sun_bitangent_bias[4];
    std::uint32_t dims_samples_frame[4];
    float contact_params[4];
};
static_assert(sizeof(SunRayCbCpu) <= kCbAlignedBytes, "SunRayCbCpu fits 256 B alignment");

using PfnD3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PfnD3D12SerializeRootSignature = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*,
                                                        D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**,
                                                        ID3DBlob**);
using PfnCreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);

bool detect_wine() noexcept {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version") != nullptr;
}

void build_sun_basis(const float sun_dir[3], float out_t[3], float out_b[3]) noexcept {
    const float up[3] = {std::fabs(sun_dir[2]) < 0.95f ? 0.0f : 1.0f, 0.0f,
                         std::fabs(sun_dir[2]) < 0.95f ? 1.0f : 0.0f};
    out_t[0] = up[1] * sun_dir[2] - up[2] * sun_dir[1];
    out_t[1] = up[2] * sun_dir[0] - up[0] * sun_dir[2];
    out_t[2] = up[0] * sun_dir[1] - up[1] * sun_dir[0];
    const float tl =
        std::sqrt(out_t[0] * out_t[0] + out_t[1] * out_t[1] + out_t[2] * out_t[2]);
    if (tl > 1e-5f) {
        out_t[0] /= tl;
        out_t[1] /= tl;
        out_t[2] /= tl;
    } else {
        out_t[0] = 1.0f;
        out_t[1] = 0.0f;
        out_t[2] = 0.0f;
    }
    out_b[0] = sun_dir[1] * out_t[2] - sun_dir[2] * out_t[1];
    out_b[1] = sun_dir[2] * out_t[0] - sun_dir[0] * out_t[2];
    out_b[2] = sun_dir[0] * out_t[1] - sun_dir[1] * out_t[0];
}

std::uint64_t align_up(std::uint64_t v, std::uint64_t align) noexcept {
    return (v + align - 1u) & ~(align - 1u);
}

D3D12_HEAP_PROPERTIES make_heap_props(D3D12_HEAP_TYPE type) noexcept {
    D3D12_HEAP_PROPERTIES p{};
    p.Type = type;
    p.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    p.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    p.CreationNodeMask = 1;
    p.VisibleNodeMask = 1;
    return p;
}

D3D12_RESOURCE_DESC make_buffer_desc(std::uint64_t bytes,
                                     D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) noexcept {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Alignment = 0;
    d.Width = bytes;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    return d;
}

}  // namespace

struct Dxr11Bridge::Impl {
    HMODULE mod_d3d12 = nullptr;
    HMODULE mod_dxgi = nullptr;
    PfnD3D12CreateDevice pfn_create_device = nullptr;
    PfnD3D12SerializeRootSignature pfn_serialize_rs = nullptr;
    PfnCreateDXGIFactory1 pfn_create_dxgi = nullptr;

    ID3D11Device* bound_d11 = nullptr;
    ComPtr<ID3D11Device5> d11_dev5;
    ComPtr<ID3D11Fence> d11_fence;
    ComPtr<ID3D11Texture2D> d11_depth_tex;
    ComPtr<ID3D11RenderTargetView> d11_depth_rtv;
    ComPtr<ID3D11Texture2D> d11_vis_tex;
    ComPtr<ID3D11ShaderResourceView> d11_vis_srv;

    ComPtr<ID3D12Device5> d12_dev;
    ComPtr<ID3D12CommandQueue> d12_queue;
    ComPtr<ID3D12Fence> d12_fence;
    HANDLE fence_event = nullptr;
    std::uint64_t fence_val = 0;
    std::uint64_t slot_fence_val[kFrameRing]{0, 0};
    bool slot_has_query[kFrameRing]{false, false};

    ComPtr<ID3D12CommandAllocator> cmd_alloc[kFrameRing];
    ComPtr<ID3D12CommandAllocator> build_alloc;
    ComPtr<ID3D12GraphicsCommandList4> cmd_list;
    ComPtr<ID3D12RootSignature> root_sig;
    ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12DescriptorHeap> srv_uav_heap;
    std::uint32_t desc_stride = 0;

    ComPtr<ID3D12Resource> cb_upload;
    std::uint8_t* cb_mapped = nullptr;

    ComPtr<ID3D12Resource> d12_depth_tex;
    ComPtr<ID3D12Resource> d12_vis_tex;
    std::uint32_t tex_w = 0;
    std::uint32_t tex_h = 0;

    ComPtr<ID3D12Resource> vertex_buf;
    ComPtr<ID3D12Resource> index_buf;
    ComPtr<ID3D12Resource> blas_buf;
    ComPtr<ID3D12Resource> tlas_buf;
    ComPtr<ID3D12Resource> instance_buf;
    std::uint32_t tri_count = 0;

    ComPtr<ID3D12QueryHeap> ts_heap;
    ComPtr<ID3D12Resource> ts_readback;
    std::uint64_t gpu_ts_freq = 0;

    bool probed = false;
    bool dxr_ok = false;
    bool wine = false;
    double last_ms = 0.0;
    char adapter[128]{};
    char err_msg[128]{};

    bool fail_hr(const char* stage, HRESULT hr) noexcept {
        std::snprintf(err_msg, sizeof(err_msg), "%s (0x%08lX)", stage,
                      static_cast<unsigned long>(hr));
        return false;
    }

    ~Impl() {
        // Static destructors inside DollyNative.dll run under the Windows OS
        // Loader Lock during DLL_PROCESS_DETACH. Explicit release_gpu() cleans
        // up all COM/D3D12 resources cleanly during normal overlay teardown;
        // on abnormal process exit, detach remaining COM pointers and skip
        // WaitForSingleObject / FreeLibrary to guarantee zero loader-lock deadlock.
        if (cb_upload && cb_mapped)
            cb_mapped = nullptr;
        if (fence_event) {
            CloseHandle(fence_event);
            fence_event = nullptr;
        }
        d11_depth_rtv.Detach();
        d11_depth_tex.Detach();
        d11_vis_srv.Detach();
        d11_vis_tex.Detach();
        d12_depth_tex.Detach();
        d12_vis_tex.Detach();
        tlas_buf.Detach();
        blas_buf.Detach();
        instance_buf.Detach();
        vertex_buf.Detach();
        index_buf.Detach();
        cb_upload.Detach();
        ts_readback.Detach();
        ts_heap.Detach();
        srv_uav_heap.Detach();
        pso.Detach();
        root_sig.Detach();
        cmd_list.Detach();
        build_alloc.Detach();
        for (auto& a : cmd_alloc)
            a.Detach();
        d11_fence.Detach();
        d11_dev5.Detach();
        d12_fence.Detach();
        d12_queue.Detach();
        d12_dev.Detach();
    }

    void wait_fence_value(std::uint64_t target) noexcept {
        if (!d12_fence || target == 0)
            return;
        if (d12_fence->GetCompletedValue() >= target)
            return;
        if (fence_event) {
            if (SUCCEEDED(d12_fence->SetEventOnCompletion(target, fence_event)))
                WaitForSingleObject(fence_event, 5000);
        }
    }

    void wait_gpu_idle() noexcept {
        if (!d12_queue || !d12_fence)
            return;
        const std::uint64_t target = ++fence_val;
        if (SUCCEEDED(d12_queue->Signal(d12_fence.Get(), target)))
            wait_fence_value(target);
    }

    void release_shared_textures() noexcept {
        d11_depth_rtv.Reset();
        d11_depth_tex.Reset();
        d11_vis_srv.Reset();
        d11_vis_tex.Reset();
        d12_depth_tex.Reset();
        d12_vis_tex.Reset();
        tex_w = 0;
        tex_h = 0;
    }

    void release_geometry() noexcept {
        wait_gpu_idle();
        tlas_buf.Reset();
        blas_buf.Reset();
        instance_buf.Reset();
        vertex_buf.Reset();
        index_buf.Reset();
        tri_count = 0;
    }

    void release_device_resources_only() noexcept {
        wait_gpu_idle();
        release_shared_textures();
        tlas_buf.Reset();
        blas_buf.Reset();
        instance_buf.Reset();
        vertex_buf.Reset();
        index_buf.Reset();
        tri_count = 0;
        if (cb_upload && cb_mapped) {
            cb_upload->Unmap(0, nullptr);
            cb_mapped = nullptr;
        }
        cb_upload.Reset();
        ts_readback.Reset();
        ts_heap.Reset();
        srv_uav_heap.Reset();
        pso.Reset();
        root_sig.Reset();
        cmd_list.Reset();
        build_alloc.Reset();
        for (auto& a : cmd_alloc)
            a.Reset();
        d11_fence.Reset();
        d11_dev5.Reset();
        d12_fence.Reset();
        d12_queue.Reset();
        d12_dev.Reset();
        if (fence_event) {
            CloseHandle(fence_event);
            fence_event = nullptr;
        }
        dxr_ok = false;
        fence_val = 0;
        slot_fence_val[0] = slot_fence_val[1] = 0;
        slot_has_query[0] = slot_has_query[1] = false;
        gpu_ts_freq = 0;
    }

    void release_all() noexcept {
        release_device_resources_only();
        bound_d11 = nullptr;
        probed = false;
    }

    bool load_dlls() noexcept {
        if (pfn_create_device && pfn_serialize_rs && pfn_create_dxgi)
            return true;
        if (!mod_d3d12)
            mod_d3d12 = LoadLibraryW(L"d3d12.dll");
        if (!mod_dxgi)
            mod_dxgi = LoadLibraryW(L"dxgi.dll");
        if (!mod_d3d12 || !mod_dxgi)
            return false;
        pfn_create_device = reinterpret_cast<PfnD3D12CreateDevice>(
            GetProcAddress(mod_d3d12, "D3D12CreateDevice"));
        pfn_serialize_rs = reinterpret_cast<PfnD3D12SerializeRootSignature>(
            GetProcAddress(mod_d3d12, "D3D12SerializeRootSignature"));
        pfn_create_dxgi = reinterpret_cast<PfnCreateDXGIFactory1>(
            GetProcAddress(mod_dxgi, "CreateDXGIFactory1"));
        return pfn_create_device && pfn_serialize_rs && pfn_create_dxgi;
    }

    bool create_shared_textures(std::uint32_t w, std::uint32_t h) noexcept {
        if (d12_depth_tex && d12_vis_tex && d11_depth_rtv && d11_vis_srv && tex_w == w &&
            tex_h == h)
            return true;
        wait_gpu_idle();
        release_shared_textures();

        HRESULT hr = S_OK;
        // Create shared NT-handle textures on DX11 and open them in DX12 via OpenSharedHandle.
        D3D11_TEXTURE2D_DESC dd{};
        dd.Width = w;
        dd.Height = h;
        dd.MipLevels = 1;
        dd.ArraySize = 1;
        dd.Format = DXGI_FORMAT_R32_FLOAT;
        dd.SampleDesc.Count = 1;
        dd.Usage = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        dd.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        hr = d11_dev5->CreateTexture2D(&dd, nullptr, &d11_depth_tex);
        if (FAILED(hr))
            return fail_hr("D3D11CreateTexture2D(shared_depth)", hr);

        D3D11_TEXTURE2D_DESC vd = dd;
        vd.Format = DXGI_FORMAT_R8G8_UNORM;
        vd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        hr = d11_dev5->CreateTexture2D(&vd, nullptr, &d11_vis_tex);
        if (FAILED(hr)) {
            release_shared_textures();
            return fail_hr("D3D11CreateTexture2D(shared_vis)", hr);
        }

        hr = d11_dev5->CreateRenderTargetView(d11_depth_tex.Get(), nullptr, &d11_depth_rtv);
        if (FAILED(hr)) {
            release_shared_textures();
            return fail_hr("CreateRTV(depth)", hr);
        }
        hr = d11_dev5->CreateShaderResourceView(d11_vis_tex.Get(), nullptr, &d11_vis_srv);
        if (FAILED(hr)) {
            release_shared_textures();
            return fail_hr("CreateSRV(vis)", hr);
        }

        ComPtr<IDXGIResource1> r_depth, r_vis;
        if (FAILED(d11_depth_tex.As(&r_depth)) || FAILED(d11_vis_tex.As(&r_vis))) {
            release_shared_textures();
            return fail_hr("QI(IDXGIResource1)", E_NOINTERFACE);
        }

        HANDLE h_depth = nullptr;
        HANDLE h_vis = nullptr;
        hr = r_depth->CreateSharedHandle(
            nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &h_depth);
        if (FAILED(hr)) {
            release_shared_textures();
            return fail_hr("DXGICreateSharedHandle(depth)", hr);
        }
        hr = r_vis->CreateSharedHandle(
            nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &h_vis);
        if (FAILED(hr)) {
            CloseHandle(h_depth);
            release_shared_textures();
            return fail_hr("DXGICreateSharedHandle(vis)", hr);
        }

        const HRESULT hr1 = d12_dev->OpenSharedHandle(h_depth, IID_PPV_ARGS(&d12_depth_tex));
        const HRESULT hr2 = d12_dev->OpenSharedHandle(h_vis, IID_PPV_ARGS(&d12_vis_tex));
        CloseHandle(h_depth);
        CloseHandle(h_vis);
        if (FAILED(hr1)) {
            release_shared_textures();
            return fail_hr("D3D12OpenSharedHandle(depth)", hr1);
        }
        if (FAILED(hr2)) {
            release_shared_textures();
            return fail_hr("D3D12OpenSharedHandle(vis)", hr2);
        }

        // Populate DX12 shader-visible descriptor heap: slot 0 = gDepth SRV (t0), slot 1 = gVisOut UAV (u0).
        D3D12_CPU_DESCRIPTOR_HANDLE cpu_h = srv_uav_heap->GetCPUDescriptorHandleForHeapStart();
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R32_FLOAT;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels = 1;
        d12_dev->CreateShaderResourceView(d12_depth_tex.Get(), &sd, cpu_h);

        cpu_h.ptr += desc_stride;
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R8G8_UNORM;
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        ud.Texture2D.MipSlice = 0;
        d12_dev->CreateUnorderedAccessView(d12_vis_tex.Get(), nullptr, &ud, cpu_h);

        tex_w = w;
        tex_h = h;
        return true;
    }

    bool init_device(ID3D11Device* d11_dev) noexcept {
        if (probed && bound_d11 == d11_dev)
            return dxr_ok;
        release_all();
        bound_d11 = d11_dev;
        probed = true;
        dxr_ok = false;
        adapter[0] = '\0';
        err_msg[0] = '\0';
        HRESULT hr = S_OK;

        // Wine gate: fail closed cleanly to DX11 depth raymarch fallback.
        wine = detect_wine();
        if (wine) {
            std::snprintf(adapter, sizeof(adapter), "Wine (DXR 1.1 disabled)");
            return false;
        }
        if (!d11_dev || !load_dlls())
            return false;

        // Require ID3D11Device5 for shared NT resources and shared fences.
        if (FAILED(d11_dev->QueryInterface(IID_PPV_ARGS(&d11_dev5))))
            return false;

        // Helper: clean up partial COM objects while keeping probed=true & bound_d11
        // pinned so a failing or non-DXR GPU never retries D3D12 init every frame.
        auto fail_device = [&]() noexcept -> bool {
            release_device_resources_only();
            return false;
        };

        // Match exact DXGI adapter LUID of the DX11 device.
        ComPtr<IDXGIDevice> dxgi_dev;
        ComPtr<IDXGIAdapter> dxgi_ad;
        DXGI_ADAPTER_DESC ad_desc{};
        if (FAILED(d11_dev->QueryInterface(IID_PPV_ARGS(&dxgi_dev))) ||
            FAILED(dxgi_dev->GetAdapter(&dxgi_ad)) || FAILED(dxgi_ad->GetDesc(&ad_desc)))
            return fail_device();
        WideCharToMultiByte(CP_UTF8, 0, ad_desc.Description, -1, adapter,
                            static_cast<int>(sizeof(adapter)), nullptr, nullptr);

        // Skip WARP / Basic Render Driver for DXR 1.1 interop cleanly.
        if (ad_desc.VendorId == 0x1414u && ad_desc.DeviceId == 0x8Cu)
            return fail_device();

        ComPtr<IDXGIFactory4> factory4;
        if (FAILED(pfn_create_dxgi(IID_PPV_ARGS(&factory4))))
            return fail_device();
        ComPtr<IDXGIAdapter1> matched;
        if (FAILED(factory4->EnumAdapterByLuid(ad_desc.AdapterLuid, IID_PPV_ARGS(&matched))))
            return fail_device();

        ComPtr<ID3D12Device> base_dev;
        if (FAILED(pfn_create_device(matched.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&base_dev))))
            return fail_device();
        if (FAILED(base_dev.As(&d12_dev)))
            return fail_device();

        D3D12_FEATURE_DATA_D3D12_OPTIONS5 opt5{};
        if (FAILED(d12_dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opt5, sizeof(opt5))) ||
            opt5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
            return fail_device();

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        if (FAILED(d12_dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&d12_queue))))
            return fail_device();
        d12_queue->GetTimestampFrequency(&gpu_ts_freq);

        if (FAILED(d12_dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&d12_fence))))
            return fail_device();
        HANDLE h_fence = nullptr;
        if (FAILED(d12_dev->CreateSharedHandle(d12_fence.Get(), nullptr, GENERIC_ALL, nullptr,
                                               &h_fence)))
            return fail_device();
        const HRESULT hf = d11_dev5->OpenSharedFence(h_fence, IID_PPV_ARGS(&d11_fence));
        CloseHandle(h_fence);
        if (FAILED(hf))
            return fail_device();
        fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!fence_event)
            return fail_device();

        for (std::uint32_t i = 0; i < kFrameRing; ++i) {
            if (FAILED(d12_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                       IID_PPV_ARGS(&cmd_alloc[i]))))
                return fail_device();
        }
        if (FAILED(d12_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                   IID_PPV_ARGS(&build_alloc))) ||
            FAILED(d12_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_alloc[0].Get(),
                                              nullptr, IID_PPV_ARGS(&cmd_list))))
            return fail_device();
        cmd_list->Close();

        // Root signature: b0 (CBV), t1 (TLAS SRV), table(t0 depth SRV), table(u0 vis UAV).
        D3D12_DESCRIPTOR_RANGE srv_range{};
        srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srv_range.NumDescriptors = 1;
        srv_range.BaseShaderRegister = 0;
        srv_range.OffsetInDescriptorsFromTableStart = 0;

        D3D12_DESCRIPTOR_RANGE uav_range{};
        uav_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uav_range.NumDescriptors = 1;
        uav_range.BaseShaderRegister = 0;
        uav_range.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER params[4]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[1].Descriptor.ShaderRegister = 1;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1;
        params[2].DescriptorTable.pDescriptorRanges = &srv_range;
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable.NumDescriptorRanges = 1;
        params[3].DescriptorTable.pDescriptorRanges = &uav_range;
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 4;
        rsd.pParameters = params;
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
        ComPtr<ID3DBlob> rs_blob, rs_err;
        if (FAILED(pfn_serialize_rs(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &rs_err)) ||
            FAILED(d12_dev->CreateRootSignature(0, rs_blob->GetBufferPointer(),
                                                rs_blob->GetBufferSize(),
                                                IID_PPV_ARGS(&root_sig))))
            return fail_device();

        // Compute pipeline state using precompiled SM 6.5 DXIL bytecode.
        D3D12_COMPUTE_PIPELINE_STATE_DESC psod{};
        psod.pRootSignature = root_sig.Get();
        psod.CS.pShaderBytecode = kDxrSunRayQueryDxil;
        psod.CS.BytecodeLength = kDxrSunRayQueryDxilSize;
        hr = d12_dev->CreateComputePipelineState(&psod, IID_PPV_ARGS(&pso));
        if (FAILED(hr)) {
            release_device_resources_only();
            return fail_hr("CreateComputePipelineState", hr);
        }

        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 2;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(d12_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_uav_heap))))
            return fail_device();
        desc_stride = d12_dev->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        const D3D12_HEAP_PROPERTIES up_heap = make_heap_props(D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RESOURCE_DESC cb_desc = make_buffer_desc(kCbAlignedBytes * kFrameRing);
        if (FAILED(d12_dev->CreateCommittedResource(
                &up_heap, D3D12_HEAP_FLAG_NONE, &cb_desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&cb_upload))) ||
            FAILED(cb_upload->Map(0, nullptr, reinterpret_cast<void**>(&cb_mapped))))
            return fail_device();

        // Timestamp query heap & readback buffer for accurate hardware GPU dispatch timing.
        D3D12_QUERY_HEAP_DESC qhd{};
        qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qhd.Count = kFrameRing * 2u;
        if (SUCCEEDED(d12_dev->CreateQueryHeap(&qhd, IID_PPV_ARGS(&ts_heap)))) {
            const D3D12_HEAP_PROPERTIES rb_heap = make_heap_props(D3D12_HEAP_TYPE_READBACK);
            const D3D12_RESOURCE_DESC rb_desc =
                make_buffer_desc(sizeof(std::uint64_t) * kFrameRing * 2u);
            if (FAILED(d12_dev->CreateCommittedResource(
                    &rb_heap, D3D12_HEAP_FLAG_NONE, &rb_desc, D3D12_RESOURCE_STATE_COPY_DEST,
                    nullptr, IID_PPV_ARGS(&ts_readback)))) {
                ts_heap.Reset();
            }
        }

        dxr_ok = true;
        return true;
    }

    bool build_blas_tlas(const float* positions_xyz, std::uint32_t vertex_count,
                         const std::uint32_t* indices, std::uint32_t index_count) noexcept {
        if (!dxr_ok || !positions_xyz || !indices || vertex_count < 3 || index_count < 3 ||
            (index_count % 3u) != 0)
            return false;
        release_geometry();

        const std::uint64_t vb_bytes = static_cast<std::uint64_t>(vertex_count) * 12u;
        const std::uint64_t ib_bytes = static_cast<std::uint64_t>(index_count) * 4u;
        const D3D12_HEAP_PROPERTIES def_heap = make_heap_props(D3D12_HEAP_TYPE_DEFAULT);
        const D3D12_HEAP_PROPERTIES up_heap = make_heap_props(D3D12_HEAP_TYPE_UPLOAD);

        ComPtr<ID3D12Resource> vb_up, ib_up, scratch;
        const D3D12_RESOURCE_DESC vb_desc = make_buffer_desc(vb_bytes);
        const D3D12_RESOURCE_DESC ib_desc = make_buffer_desc(ib_bytes);

        if (FAILED(d12_dev->CreateCommittedResource(&def_heap, D3D12_HEAP_FLAG_NONE, &vb_desc,
                                                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(&vertex_buf))) ||
            FAILED(d12_dev->CreateCommittedResource(&def_heap, D3D12_HEAP_FLAG_NONE, &ib_desc,
                                                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(&index_buf))) ||
            FAILED(d12_dev->CreateCommittedResource(&up_heap, D3D12_HEAP_FLAG_NONE, &vb_desc,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                    IID_PPV_ARGS(&vb_up))) ||
            FAILED(d12_dev->CreateCommittedResource(&up_heap, D3D12_HEAP_FLAG_NONE, &ib_desc,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                    IID_PPV_ARGS(&ib_up)))) {
            release_geometry();
            return false;
        }

        void* ptr = nullptr;
        if (FAILED(vb_up->Map(0, nullptr, &ptr))) {
            release_geometry();
            return false;
        }
        std::memcpy(ptr, positions_xyz, static_cast<std::size_t>(vb_bytes));
        vb_up->Unmap(0, nullptr);

        if (FAILED(ib_up->Map(0, nullptr, &ptr))) {
            release_geometry();
            return false;
        }
        std::memcpy(ptr, indices, static_cast<std::size_t>(ib_bytes));
        ib_up->Unmap(0, nullptr);

        D3D12_RAYTRACING_GEOMETRY_DESC geom{};
        geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geom.Triangles.Transform3x4 = 0;
        geom.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
        geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geom.Triangles.IndexCount = index_count;
        geom.Triangles.VertexCount = vertex_count;
        geom.Triangles.IndexBuffer = index_buf->GetGPUVirtualAddress();
        geom.Triangles.VertexBuffer.StartAddress = vertex_buf->GetGPUVirtualAddress();
        geom.Triangles.VertexBuffer.StrideInBytes = 12;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blas_in{};
        blas_in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        blas_in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        blas_in.NumDescs = 1;
        blas_in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        blas_in.pGeometryDescs = &geom;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO blas_info{};
        d12_dev->GetRaytracingAccelerationStructurePrebuildInfo(&blas_in, &blas_info);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlas_in{};
        tlas_in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tlas_in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        tlas_in.NumDescs = 1;
        tlas_in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlas_info{};
        d12_dev->GetRaytracingAccelerationStructurePrebuildInfo(&tlas_in, &tlas_info);

        const std::uint64_t blas_bytes = align_up(blas_info.ResultDataMaxSizeInBytes, 256u);
        const std::uint64_t tlas_bytes = align_up(tlas_info.ResultDataMaxSizeInBytes, 256u);
        const std::uint64_t scratch_bytes =
            align_up(std::max(blas_info.ScratchDataSizeInBytes, tlas_info.ScratchDataSizeInBytes),
                     256u);

        const D3D12_RESOURCE_DESC blas_desc =
            make_buffer_desc(blas_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        const D3D12_RESOURCE_DESC tlas_desc =
            make_buffer_desc(tlas_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        const D3D12_RESOURCE_DESC scr_desc =
            make_buffer_desc(scratch_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        const D3D12_RESOURCE_DESC inst_desc = make_buffer_desc(sizeof(D3D12_RAYTRACING_INSTANCE_DESC));

        if (FAILED(d12_dev->CreateCommittedResource(
                &def_heap, D3D12_HEAP_FLAG_NONE, &blas_desc,
                D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr,
                IID_PPV_ARGS(&blas_buf))) ||
            FAILED(d12_dev->CreateCommittedResource(
                &def_heap, D3D12_HEAP_FLAG_NONE, &tlas_desc,
                D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr,
                IID_PPV_ARGS(&tlas_buf))) ||
            FAILED(d12_dev->CreateCommittedResource(
                &def_heap, D3D12_HEAP_FLAG_NONE, &scr_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                nullptr, IID_PPV_ARGS(&scratch))) ||
            FAILED(d12_dev->CreateCommittedResource(
                &up_heap, D3D12_HEAP_FLAG_NONE, &inst_desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&instance_buf)))) {
            release_geometry();
            return false;
        }

        D3D12_RAYTRACING_INSTANCE_DESC inst{};
        inst.Transform[0][0] = 1.0f;
        inst.Transform[1][1] = 1.0f;
        inst.Transform[2][2] = 1.0f;
        inst.InstanceID = 0;
        inst.InstanceMask = 0xFFu;
        inst.InstanceContributionToHitGroupIndex = 0;
        inst.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        inst.AccelerationStructure = blas_buf->GetGPUVirtualAddress();

        if (FAILED(instance_buf->Map(0, nullptr, &ptr))) {
            release_geometry();
            return false;
        }
        std::memcpy(ptr, &inst, sizeof(inst));
        instance_buf->Unmap(0, nullptr);
        tlas_in.InstanceDescs = instance_buf->GetGPUVirtualAddress();

        if (FAILED(build_alloc->Reset()) ||
            FAILED(cmd_list->Reset(build_alloc.Get(), nullptr))) {
            release_geometry();
            return false;
        }

        cmd_list->CopyBufferRegion(vertex_buf.Get(), 0, vb_up.Get(), 0, vb_bytes);
        cmd_list->CopyBufferRegion(index_buf.Get(), 0, ib_up.Get(), 0, ib_bytes);

        D3D12_RESOURCE_BARRIER copy_barriers[2]{};
        copy_barriers[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        copy_barriers[0].Transition.pResource = vertex_buf.Get();
        copy_barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        copy_barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        copy_barriers[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

        copy_barriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        copy_barriers[1].Transition.pResource = index_buf.Get();
        copy_barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        copy_barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        copy_barriers[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd_list->ResourceBarrier(2, copy_barriers);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC blas_build{};
        blas_build.DestAccelerationStructureData = blas_buf->GetGPUVirtualAddress();
        blas_build.Inputs = blas_in;
        blas_build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
        cmd_list->BuildRaytracingAccelerationStructure(&blas_build, 0, nullptr);

        D3D12_RESOURCE_BARRIER uav_bar[2]{};
        uav_bar[0].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav_bar[0].UAV.pResource = blas_buf.Get();
        uav_bar[1].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav_bar[1].UAV.pResource = scratch.Get();
        cmd_list->ResourceBarrier(2, uav_bar);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlas_build{};
        tlas_build.DestAccelerationStructureData = tlas_buf->GetGPUVirtualAddress();
        tlas_build.Inputs = tlas_in;
        tlas_build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
        cmd_list->BuildRaytracingAccelerationStructure(&tlas_build, 0, nullptr);

        D3D12_RESOURCE_BARRIER tlas_uav{};
        tlas_uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        tlas_uav.UAV.pResource = tlas_buf.Get();
        cmd_list->ResourceBarrier(1, &tlas_uav);

        if (FAILED(cmd_list->Close())) {
            release_geometry();
            return false;
        }
        ID3D12CommandList* lists[1] = {cmd_list.Get()};
        d12_queue->ExecuteCommandLists(1, lists);
        wait_gpu_idle();
        tri_count = index_count / 3u;
        return true;
    }

    bool dispatch(ID3D11DeviceContext* d11_ctx, const float inv_view_proj[16],
                  const dxr_sun_wire::Config& cfg, bool reverse_z,
                  std::uint32_t frame_index) noexcept {
        if (!dxr_ok || !tlas_buf || !d12_depth_tex || !d12_vis_tex || !d11_ctx || !inv_view_proj)
            return false;

        ComPtr<ID3D11DeviceContext4> d11_ctx4;
        if (FAILED(d11_ctx->QueryInterface(IID_PPV_ARGS(&d11_ctx4))))
            return false;

        const std::uint32_t slot = frame_index % kFrameRing;
        // Ensure this ring slot's allocator & timestamp readback from 2 frames ago have completed.
        if (slot_fence_val[slot] != 0) {
            wait_fence_value(slot_fence_val[slot]);
            if (slot_has_query[slot] && ts_readback && gpu_ts_freq > 0) {
                std::uint64_t* ts = nullptr;
                D3D12_RANGE rr{slot * 2u * sizeof(std::uint64_t),
                               (slot + 1u) * 2u * sizeof(std::uint64_t)};
                if (SUCCEEDED(ts_readback->Map(0, &rr, reinterpret_cast<void**>(&ts)))) {
                    const std::uint64_t t0 = ts[slot * 2u];
                    const std::uint64_t t1 = ts[slot * 2u + 1u];
                    if (t1 >= t0) {
                        last_ms =
                            static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(gpu_ts_freq);
                    }
                    D3D12_RANGE wr{0, 0};
                    ts_readback->Unmap(0, &wr);
                }
                slot_has_query[slot] = false;
            }
        }

        // Fill per-slot SunRayCB upload ring entry.
        SunRayCbCpu cb{};
        std::memcpy(cb.inv_view_proj, inv_view_proj, sizeof(cb.inv_view_proj));
        float sun_dir[3]{};
        dxr_sun_wire::sun_direction_from_angles(cfg.azimuth_deg, cfg.elevation_deg, sun_dir);
        float sun_t[3]{}, sun_b[3]{};
        build_sun_basis(sun_dir, sun_t, sun_b);
        constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
        const float sin_half = std::sin(cfg.softness_deg * 0.5f * kDegToRad);

        cb.sun_dir_dist[0] = sun_dir[0];
        cb.sun_dir_dist[1] = sun_dir[1];
        cb.sun_dir_dist[2] = sun_dir[2];
        cb.sun_dir_dist[3] = cfg.ray_distance;
        cb.sun_tangent_sin[0] = sun_t[0];
        cb.sun_tangent_sin[1] = sun_t[1];
        cb.sun_tangent_sin[2] = sun_t[2];
        cb.sun_tangent_sin[3] = sin_half;
        cb.sun_bitangent_bias[0] = sun_b[0];
        cb.sun_bitangent_bias[1] = sun_b[1];
        cb.sun_bitangent_bias[2] = sun_b[2];
        cb.sun_bitangent_bias[3] = cfg.bias;
        cb.dims_samples_frame[0] = tex_w;
        cb.dims_samples_frame[1] = tex_h;
        cb.dims_samples_frame[2] = cfg.soft_penumbra() ? 2u : 1u;
        cb.dims_samples_frame[3] = frame_index;
        cb.contact_params[0] = cfg.contact_thickness;
        cb.contact_params[1] = reverse_z ? 1.0f : 0.0f;
        cb.contact_params[2] = cfg.soft_penumbra() ? 1.0f : 0.0f;
        cb.contact_params[3] = 0.0f;
        std::memcpy(cb_mapped + slot * kCbAlignedBytes, &cb, sizeof(cb));

        // 1. DX11 signals shared fence after writing shared depth texture, then flushes.
        const std::uint64_t d11_done = ++fence_val;
        if (FAILED(d11_ctx4->Signal(d11_fence.Get(), d11_done)))
            return false;
        d11_ctx->Flush();

        // 2. DX12 GPU-waits for DX11 depth copy (zero CPU stall).
        if (FAILED(d12_queue->Wait(d12_fence.Get(), d11_done)))
            return false;

        // 3. Record and execute SM 6.5 RayQuery compute pass.
        if (FAILED(cmd_alloc[slot]->Reset()) ||
            FAILED(cmd_list->Reset(cmd_alloc[slot].Get(), pso.Get())))
            return false;

        D3D12_RESOURCE_BARRIER pre[2]{};
        pre[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        pre[0].Transition.pResource = d12_depth_tex.Get();
        pre[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        pre[0].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        pre[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

        pre[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        pre[1].Transition.pResource = d12_vis_tex.Get();
        pre[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        pre[1].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        pre[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd_list->ResourceBarrier(2, pre);

        ID3D12DescriptorHeap* heaps[1] = {srv_uav_heap.Get()};
        cmd_list->SetDescriptorHeaps(1, heaps);
        cmd_list->SetComputeRootSignature(root_sig.Get());
        cmd_list->SetComputeRootConstantBufferView(
            0, cb_upload->GetGPUVirtualAddress() + slot * kCbAlignedBytes);
        cmd_list->SetComputeRootShaderResourceView(1, tlas_buf->GetGPUVirtualAddress());
        D3D12_GPU_DESCRIPTOR_HANDLE gpu_h = srv_uav_heap->GetGPUDescriptorHandleForHeapStart();
        cmd_list->SetComputeRootDescriptorTable(2, gpu_h);
        gpu_h.ptr += desc_stride;
        cmd_list->SetComputeRootDescriptorTable(3, gpu_h);

        const bool use_ts = (ts_heap && ts_readback && gpu_ts_freq > 0);
        if (use_ts)
            cmd_list->EndQuery(ts_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u);

        cmd_list->Dispatch((tex_w + 7u) / 8u, (tex_h + 7u) / 8u, 1u);

        if (use_ts) {
            cmd_list->EndQuery(ts_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u + 1u);
            cmd_list->ResolveQueryData(ts_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u, 2u,
                                       ts_readback.Get(), slot * 2u * sizeof(std::uint64_t));
            slot_has_query[slot] = true;
        }

        D3D12_RESOURCE_BARRIER post[2]{};
        post[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        post[0].Transition.pResource = d12_depth_tex.Get();
        post[0].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        post[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
        post[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

        post[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        post[1].Transition.pResource = d12_vis_tex.Get();
        post[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        post[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
        post[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd_list->ResourceBarrier(2, post);

        if (FAILED(cmd_list->Close()))
            return false;

        const auto wall_t0 = std::chrono::steady_clock::now();
        ID3D12CommandList* lists[1] = {cmd_list.Get()};
        d12_queue->ExecuteCommandLists(1, lists);

        // 4. DX12 signals shared fence and DX11 GPU-waits before reading shared vis SRV.
        const std::uint64_t d12_done = ++fence_val;
        if (FAILED(d12_queue->Signal(d12_fence.Get(), d12_done)))
            return false;
        slot_fence_val[slot] = d12_done;

        if (FAILED(d11_ctx4->Wait(d11_fence.Get(), d12_done)))
            return false;

        if (!use_ts) {
            const auto wall_t1 = std::chrono::steady_clock::now();
            last_ms =
                std::chrono::duration<double, std::milli>(wall_t1 - wall_t0).count();
        }
        return true;
    }
};

Dxr11Bridge::Dxr11Bridge() : impl_(std::make_unique<Impl>()) {}
Dxr11Bridge::~Dxr11Bridge() = default;

bool Dxr11Bridge::ensure_ready(ID3D11Device* d11_dev, std::uint32_t width,
                               std::uint32_t height) noexcept {
    if (!impl_->init_device(d11_dev))
        return false;
    return impl_->create_shared_textures(width, height);
}

bool Dxr11Bridge::upload_geometry(const float* positions_xyz, std::uint32_t vertex_count,
                                  const std::uint32_t* indices,
                                  std::uint32_t index_count) noexcept {
    return impl_->build_blas_tlas(positions_xyz, vertex_count, indices, index_count);
}

void Dxr11Bridge::clear_geometry() noexcept { impl_->release_geometry(); }

ID3D11Texture2D* Dxr11Bridge::shared_depth_d11() const noexcept {
    return impl_->d11_depth_tex.Get();
}

ID3D11RenderTargetView* Dxr11Bridge::shared_depth_rtv_d11() const noexcept {
    return impl_->d11_depth_rtv.Get();
}

ID3D11ShaderResourceView* Dxr11Bridge::shared_vis_srv_d11() const noexcept {
    return impl_->d11_vis_srv.Get();
}

bool Dxr11Bridge::dispatch_rays(ID3D11DeviceContext* d11_ctx, const float inv_view_proj[16],
                                const dxr_sun_wire::Config& cfg, bool reverse_z,
                                std::uint32_t frame_index) noexcept {
    return impl_->dispatch(d11_ctx, inv_view_proj, cfg, reverse_z, frame_index);
}

bool Dxr11Bridge::dxr_supported() const noexcept { return impl_->dxr_ok; }
bool Dxr11Bridge::wine_detected() const noexcept { return impl_->wine; }
bool Dxr11Bridge::has_geometry() const noexcept { return impl_->tlas_buf != nullptr; }
std::uint32_t Dxr11Bridge::triangle_count() const noexcept { return impl_->tri_count; }
double Dxr11Bridge::last_dxr_ms() const noexcept { return impl_->last_ms; }
const char* Dxr11Bridge::adapter_name() const noexcept { return impl_->adapter; }
const char* Dxr11Bridge::last_error() const noexcept { return impl_->err_msg; }
void Dxr11Bridge::release_gpu() noexcept { impl_->release_all(); }

}  // namespace dolly::dxr_sun_dx11::detail
